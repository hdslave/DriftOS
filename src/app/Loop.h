// The UI thread's frame loop: platform events, panel events, a frame, the real-time log, termination requests.
// Without a draw hook (no GUI) the frame is a plain fill that shows the loop is alive.
#pragma once

#include "app/FramePacer.h"
#include "app/StripInput.h"
#include "base/os/Signals.h"
#include "hal/Platform.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace app
{
struct LoopOptions
{
    double runSeconds = 0.0; // 0 = until asked to quit
    double frameHz = 60.0;
    hal::RenderBackend backend = hal::RenderBackend::Soft;
    bool showStartupFrame = false;
};

struct LoopResult
{
    std::uint64_t frames = 0;
    std::uint64_t panelEvents = 0;
    int signal = 0;            // the termination signal that ended it
    bool windowClosed = false; // pumpEvents() returned false
};

class Loop
{
public:
    Loop(hal::Platform& platform, LoopOptions options, base::os::TerminationRequests* termination);
    ~Loop();
    // Runs on the calling (UI) thread.
    LoopResult run();
    // Called on the UI thread once per frame, after the platform's events (the console, later the GUI).
    void setFrameHook(std::function<void()> hook) { frameHook_ = std::move(hook); }
    // Before each frame, the GUI receives controls and touch events, oldest available report first.
    // The strip can also reach the control hook after drawing, before the active frame sleeps.
    // The draw hook replaces the loop's own "alive" frame and reports whether it drew.
    void setControlHook(std::function<void(const hal::ControlEvent&)> hook) { controlHook_ = std::move(hook); }
    void setTouchHook(std::function<void(const hal::TouchEvent&)> hook) { touchHook_ = std::move(hook); }
    void setDrawHook(std::function<bool(hal::RenderSurface&)> hook) { drawHook_ = std::move(hook); }
    // Checked only with a waiting strip report. False leaves it for the normal pre-frame dispatch.
    void setEarlyStripPredicate(std::function<bool()> predicate) { earlyStripPredicate_ = std::move(predicate); }
    void setIdlePredicate(std::function<bool()> predicate) { idlePredicate_ = std::move(predicate); }
    // Called once, right after the first frame the loop put on the screen (the draw hook drew, or the loop's own
    // frame): the program's screen is up (the boot menu's first-frame receipt, app/FirstFrameReceipt.h).
    void setFirstFrameHook(std::function<void()> hook) { firstFrameHook_ = std::move(hook); }
    // When the display's refresh that the frame being drawn is for begins (FramePacer.h); 0: not known. [ui]
    std::int64_t refreshNs() const noexcept { return pacer_ ? pacer_->refreshNs() : 0; }
    // Asks run() to return after the current frame. [any]
    void quit() noexcept { quit_.store(true, std::memory_order_relaxed); }

private:
    struct InputState;
    bool drainInput(hal::Panel* panel, LoopResult& result, InputState& input, std::int64_t stripDeadline = 0);
    bool drawFrame(std::uint64_t frame); // true when a frame was presented
    bool drawGles(std::uint64_t frame);

    hal::Platform& platform_;
    LoopOptions options_;
    base::os::TerminationRequests* termination_;
    std::unique_ptr<hal::RenderSurface> surface_;
    std::optional<FramePacer> pacer_; // where the display can tell its refreshes
    std::function<void()> frameHook_;
    std::function<void(const hal::ControlEvent&)> controlHook_;
    std::function<void(const hal::TouchEvent&)> touchHook_;
    std::function<bool(hal::RenderSurface&)> drawHook_;
    std::function<bool()> earlyStripPredicate_;
    std::function<bool()> idlePredicate_;
    std::function<void()> firstFrameHook_;
    bool presented_ = false;
    StripInput stripInput_; // the board's touch strip (Platform::strip) as Control::Strip events
    std::atomic<bool> quit_ {false};
};
} // namespace app
