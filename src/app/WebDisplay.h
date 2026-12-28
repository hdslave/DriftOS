// Session-only Ethernet display. The UI owns the renderer and delivers input.
// A normal-priority worker owns the listener, clients and frame compression: it converts the bands of each capture the
// renderer re-read and sends only the tiles that changed since the viewer's last frame (app/WebDisplayFrame.h). A
// frame request waits up to holdNs for the next frame, so frames reach the browser as they are read rather than when
// it next asks. While a viewer watches, the screen draws up to 30 frames a second and the viewer can skip
// captures under audio load (GuiHost::frame).
#pragma once

#include "base/threads/ThreadMap.h"
#include "hal/Display.h"
#include "hal/Input.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace gui
{
struct FrameCapture;
}

namespace app
{
class GuiHost;

namespace web
{
// UI thread only. Throttle the expensive readback, never the local controls or the audio thread.
class CaptureCadence
{
public:
    void observe(std::int64_t now, float load, std::uint64_t xruns, std::uint32_t dropped) noexcept;
    bool acquire(std::int64_t now) noexcept;

private:
    std::int64_t lastSample_ = -1, lastRead_ = -1, slowUntil_ = 0;
    std::int64_t lastDrop_ = -1, protectUntil_ = 0;
    std::uint64_t xruns_ = 0;
    std::uint32_t dropped_ = 0;
};

// True for a numeric IPv4 address or "localhost", with or without a port: what a browser sends as Host when the page
// was opened by address. A web page elsewhere can point its own name at the sampler (DNS rebinding) and would then
// count as this page's origin; its Host is still that name.
bool ownHost(std::string_view host) noexcept;
} // namespace web

class WebDisplay
{
public:
    // Empty interface = loopback. An unavailable interface never falls back to a wildcard bind.
    WebDisplay(const base::threads::ThreadMap& map, std::string interface, std::uint16_t port = 8080,
               std::int64_t holdNs = 1'000'000'000);
    ~WebDisplay();
    void toggle()
    {
        enabled_ = ! enabled_;
        if (! enabled_)
            stopPending_ = true; // Even if re-enabled before pump(), close the old listener and discard its input.
    }
    std::string code() const;
    std::string address() const;

    void localTouch(GuiHost& gui, const hal::TouchEvent& event);
    void pump(GuiHost& gui);
    // UI thread only. Borrow the session's capture for a due frame, then return it
    // to the worker after the renderer has finished filling it.
    gui::FrameCapture* beginCapture(std::uint64_t frame);
    void finishCapture(std::uint64_t frame, std::uint32_t textFocus = 0);
    void capture(const GuiHost& gui);
    // UI thread. A connected browser is asking for frames (its lease has not run out).
    bool watching() const;
    void observeAudio(float load, std::uint64_t xruns, std::uint32_t dropped);

private:
    struct Session;
    void lift(GuiHost& gui);
    base::threads::ThreadMap map_;
    std::string interface_;
    std::uint16_t port_;
    std::int64_t holdNs_;
    std::unique_ptr<Session> session_;
    bool enabled_ = false, stopPending_ = false, local_ = false, touching_ = false;
    hal::ControlEvent last_{};
    std::int64_t liftAt_ = 0, localRelease_ = 0;
};
} // namespace app
