// Session-only Ethernet display. The UI owns the renderer and delivers input.
// A normal-priority worker owns the listener, clients and frame compression.
#pragma once

#include "base/threads/ThreadMap.h"
#include "hal/Display.h"
#include "hal/Input.h"

#include <memory>
#include <string>
#include <vector>

namespace app
{
class GuiHost;

class WebDisplay
{
public:
    // Empty interface = loopback. An unavailable interface never falls back to a wildcard bind.
    WebDisplay(const base::threads::ThreadMap& map, std::string interface, std::uint16_t port = 8080);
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
    // UI thread only. Borrow the session buffer for a due frame, then return it
    // to the worker after the renderer has finished filling it.
    std::vector<std::uint32_t>* beginCapture(std::uint64_t frame);
    void finishCapture(std::uint64_t frame, hal::Size size);
    void capture(const GuiHost& gui);

private:
    struct Session;
    void lift(GuiHost& gui);
    base::threads::ThreadMap map_;
    std::string interface_;
    std::uint16_t port_;
    std::unique_ptr<Session> session_;
    bool enabled_ = false, stopPending_ = false, local_ = false, touching_ = false;
    hal::ControlEvent last_{};
    std::int64_t liftAt_ = 0, localRelease_ = 0;
};
} // namespace app
