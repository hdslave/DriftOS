#include "app/Loop.h"

#include "base/Log.h"
#include "base/os/Event.h"
#include "base/os/Poller.h"

#include <algorithm>
#include <bitset>
#include <optional>

namespace app
{
Loop::Loop(hal::Platform& platform, LoopOptions options, base::os::TerminationRequests* termination)
    : platform_(platform), options_(options), termination_(termination)
{
    if (auto* d = platform_.display())
    {
        auto s = d->createSurface(options_.backend);
        if (! s && options_.backend != hal::RenderBackend::Soft)
        {
            APP_LOG_WARN("loop", "GLES2: %s (%s) — using the software renderer", s.error().message.c_str(),
                         s.error().detail.c_str());
            s = d->createSurface(hal::RenderBackend::Soft);
        }
        if (s)
            surface_ = std::move(s.value());
        else
            APP_LOG_ERROR("loop", "no render surface: %s (%s)", s.error().message.c_str(), s.error().detail.c_str());
        if (surface_ && surface_->backend() == hal::RenderBackend::Gles2)
            if (const auto* gl = surface_->gles())
                APP_LOG_INFO("loop", "GLES2: %s, %s", reinterpret_cast<const char*>(gl->getString(hal::gl::kRenderer)),
                             reinterpret_cast<const char*>(gl->getString(hal::gl::kVersion)));
        options_.frameHz = d->mode().refreshHz > 0 ? d->mode().refreshHz : options_.frameHz;
        if (surface_ && surface_->showing() != hal::Showing::Unknown)
        {
            pacer_.emplace(platform_.clock(), *d, *surface_, options_.frameHz);
            surface_->setBeforeShown([this](std::span<const hal::Rect> changed) { pacer_->beforeShown(changed); });
        }
        if (options_.showStartupFrame)
            drawFrame(0); // the launcher receipt still belongs to the first frame of run()
    }
}

Loop::~Loop() = default;

// The same frame through GLES2: two scissored clears.
bool Loop::drawGles(std::uint64_t frame)
{
    const auto* gl = surface_->gles();
    if (gl == nullptr)
        return false;
    const auto size = surface_->size();
    const int barX = static_cast<int>((frame * 4) % static_cast<std::uint64_t>(size.width > 0 ? size.width : 1));
    gl->viewport(0, 0, size.width, size.height);
    gl->disable(hal::gl::kScissorTest);
    gl->clearColor(0x14 / 255.0f, 0x14 / 255.0f, 0x18 / 255.0f, 1.0f);
    gl->clear(hal::gl::kColorBufferBit);
    gl->enable(hal::gl::kScissorTest);
    gl->scissor(barX, 0, 80, 6); // GL's origin is the bottom-left corner
    gl->clearColor(0xE0 / 255.0f, 0x5A / 255.0f, 0x1E / 255.0f, 1.0f);
    gl->clear(hal::gl::kColorBufferBit);
    surface_->present({});
    return true;
}

bool Loop::drawFrame(std::uint64_t frame)
{
    if (! surface_)
        return false;
    if (drawHook_)
        return drawHook_(*surface_);
    if (surface_->backend() == hal::RenderBackend::Gles2)
        return drawGles(frame);
    auto* fb = surface_->backBuffer();
    if (fb == nullptr || fb->pixels == nullptr)
        return false;
    // A dark background with a slowly moving bar along the bottom: the loop is alive.
    const int w = fb->size.width, h = fb->size.height;
    const int barX = static_cast<int>((frame * 4) % static_cast<std::uint64_t>(w > 0 ? w : 1));
    for (int y = 0; y < h; ++y)
    {
        // Rows are 4-byte aligned (stride = width × 4): the void* step says so (-Wcast-align on ARM).
        auto* row = static_cast<std::uint32_t*>(static_cast<void*>(static_cast<std::uint8_t*>(fb->pixels) +
                                                                      y * fb->strideBytes));
        if (fb->format == hal::PixelFormat::Xrgb8888)
            for (int x = 0; x < w; ++x)
                row[x] = (y >= h - 6 && x >= barX && x < barX + 80) ? 0x00E05A1Eu : 0x00141418u;
    }
    surface_->present({});
    return true;
}

struct Loop::InputState
{
    std::bitset<hal::kControlCount> controls;
    bool touch = false, strip = false;

    bool anyHeld() const noexcept { return controls.any() || touch || strip; }

    // The strip-only pass can stop after looking at the head of each queue.
    // Keep those reports for the next ordered drain, even across a frame boundary.
    hal::ControlEvent control;
    hal::StripEvent stripEvent;
    hal::TouchEvent touchEvent;
    bool havePanel = false, haveStrip = false, haveTouch = false;
};

bool Loop::drainInput(hal::Panel* panel, LoopResult& result, InputState& input, std::int64_t stripDeadline)
{
    auto* strip = platform_.strip();
    const auto readStrip = [&] {
        if (! input.haveStrip && strip != nullptr)
            input.haveStrip = strip->pop(input.stripEvent);
        return input.haveStrip;
    };
    const bool stripOnly = stripDeadline != 0;
    // No extra clock read or panel/touch polling on an empty strip.
    if (stripOnly && (! readStrip() || (earlyStripPredicate_ && ! earlyStripPredicate_())))
        return false;

    auto* touch = platform_.touch();
    const auto& control = input.control;
    const auto& stripEvent = input.stripEvent;
    const auto& touchEvent = input.touchEvent;
    bool received = false;
    int remaining = 4; // bound the extra pass even if callbacks enqueue more

    // Recheck empty queues after each callback. A device can publish while a different device's report is handled.
    // Ties keep panel, strip, touch order.
    for (;;)
    {
        if (! input.havePanel && panel != nullptr)
            input.havePanel = panel->pop(input.control);
        if (! stripOnly)
            readStrip();
        if (! input.haveTouch && touch != nullptr)
            input.haveTouch = touch->pop(input.touchEvent);
        if (! input.havePanel && ! input.haveStrip && ! input.haveTouch)
            return received;
        const bool panelFirst = input.havePanel && (! input.haveStrip || control.timeNs <= stripEvent.timeNs)
                                && (! input.haveTouch || control.timeNs <= touchEvent.timeNs);
        const bool stripFirst = ! panelFirst && input.haveStrip
                                && (! input.haveTouch || stripEvent.timeNs <= touchEvent.timeNs);
        // Never pull a potentially expensive command into the gap, or pass one in the queue.
        if (stripOnly && (! stripFirst || platform_.clock().monotonicNs() >= stripDeadline))
            return received;
        received = true;

        if (panelFirst)
        {
            ++result.panelEvents;
            const auto button = static_cast<std::size_t>(control.control);
            using Kind = hal::ControlEvent::Kind;
            if (button < input.controls.size() && (control.kind == Kind::Press || control.kind == Kind::Release))
                input.controls.set(button, control.kind == Kind::Press);
            APP_LOG_DEBUG("input", "%s %.*s %d (source %u)", hal::kindName(control.kind).data(),
                          static_cast<int>(hal::nameOf(control.control).size()), hal::nameOf(control.control).data(),
                          control.value, control.source);
            if (controlHook_)
                controlHook_(control);
            input.havePanel = false;
        }
        else if (stripFirst)
        {
            input.strip = stripEvent.contact;
            hal::ControlEvent event;
            if (stripInput_.translate(stripEvent, event))
            {
                APP_LOG_DEBUG("input", "%s strip %d (source %u)", hal::kindName(event.kind).data(), event.value,
                              event.source);
                if (controlHook_)
                    controlHook_(event);
            }
            input.haveStrip = false;
            if (stripOnly && (--remaining == 0 || quit_.load(std::memory_order_relaxed) || ! readStrip()))
                return true;
        }
        else
        {
            input.touch = touchEvent.kind != hal::TouchEvent::Kind::Up;
            if (touchHook_)
                touchHook_(touchEvent);
            input.haveTouch = false;
        }
    }
}

LoopResult Loop::run()
{
    LoopResult r;
    auto& clock = platform_.clock();
    const auto start = clock.monotonicNs();
    const auto frameNs = static_cast<std::int64_t>(1e9 / options_.frameHz);
    const auto endNs = options_.runSeconds > 0 ? start + static_cast<std::int64_t>(options_.runSeconds * 1e9) : 0;
    auto next = start;
    auto* panel = platform_.panel();
    auto* wake = idlePredicate_ && endNs == 0 ? platform_.inputWake() : nullptr;
    std::optional<base::os::Poller> inputPoll;
    if (wake != nullptr && ! inputPoll.emplace().add(wake->nativeHandle(), base::os::kReadable, 0))
        wake = nullptr;
    constexpr int quietFramesBeforeIdle = 30;
    constexpr auto idleTickNs = 1'000'000'000 / 12;
    int quietFrames = 0;
    bool idle = false;
    InputState inputs;
    while (! quit_.load(std::memory_order_relaxed))
    {
        if (idle && wake != nullptr)
            wake->consume(); // before draining, so an event queued during the frame still wakes the next wait
        if (pacer_)
            pacer_->begin();
        if (! platform_.pumpEvents())
        {
            r.windowClosed = true;
            break;
        }
        const bool received = drainInput(panel, r, inputs);
        if (frameHook_)
            frameHook_();
        if (pacer_ && quit_.load(std::memory_order_relaxed))
            pacer_->rest(); // the last frame shows at once
        const bool drew = drawFrame(r.frames++);
        if (drew && ! presented_)
        {
            presented_ = true;
            if (firstFrameHook_)
                firstFrameHook_();
        }
        base::Log::instance().drainRealtime();
        if (termination_ != nullptr)
            if (const int sig = termination_->consume(); sig != 0)
            {
                r.signal = sig;
                break;
            }
        if (quit_.load(std::memory_order_relaxed) || (endNs != 0 && clock.monotonicNs() >= endNs))
            break;
        if (wake != nullptr && presented_ && ! received && ! inputs.anyHeld() && ! drew && idlePredicate_())
            quietFrames = std::min(quietFrames + 1, quietFramesBeforeIdle);
        else
            quietFrames = 0;
        const bool wasIdle = idle;
        idle = quietFrames == quietFramesBeforeIdle;
        const auto now = clock.monotonicNs();
        if (idle != wasIdle)
            next = now;
        next += idle ? std::max<std::int64_t>(frameNs, idleTickNs) : frameNs;
        if (pacer_)
        {
            if (idle)
                pacer_->rest();
            else
                next = pacer_->next(next);
        }
        if (next <= now)
            next = now; // Resume immediately and give the following update a full frame period.
        else if (idle && wake != nullptr)
        {
            base::os::PollReady ready;
            const int result = inputPoll->wait({&ready, 1}, next - now);
            if (result != 0)
                next = clock.monotonicNs();
            if (result < 0)
                wake = nullptr; // keep the active cadence if the OS wait failed
        }
        else
        {
            // Use the time left after drawing without another wakeup, frame or change of deadline.
            constexpr std::int64_t stripGuardNs = 500'000;
            if (! idle && next - now > stripGuardNs && drainInput(panel, r, inputs, next - stripGuardNs))
            {
                quietFrames = 0;
                if (quit_.load(std::memory_order_relaxed))
                    break;
            }
            clock.sleepUntilNs(next);
        }
    }
    if (pacer_ && pacer_->following())
    {
        const auto& t = pacer_->tally();
        APP_LOG_INFO("loop", "frames at %.3f Hz: %llu on time, %llu too late, %.2f ms held on average, %llu looks",
                     pacer_->refreshHz(), static_cast<unsigned long long>(t.onTime),
                     static_cast<unsigned long long>(t.late),
                     t.heldNs * 1e-6 / static_cast<double>(std::max<std::uint64_t>(t.onTime, 1)),
                     static_cast<unsigned long long>(t.looks));
    }
    return r;
}
} // namespace app
