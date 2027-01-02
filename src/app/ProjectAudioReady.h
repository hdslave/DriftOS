// After OPEN or a resume, the document is already in place but its sounds can still be on their way.
// Poll on the UI thread after the hosts' update, including the sample completions, starts and WAVE tables.
#pragma once

#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "base/Log.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace app
{
class ProjectAudioReady
{
public:
    enum class State { Waiting, Ready, Incomplete };
    static constexpr const char* kWarning = "Audio setup incomplete. Check the project before playing.";

    // Take this count before installing the project. At boot the first callback may not have run yet.
    explicit ProjectAudioReady(std::uint64_t dropped) : dropped_(dropped) {}

    State poll(double nowMs, const AppContext& context, bool package = false)
    {
        auto& samples = *context.samples;
        const auto& bridge = context.engine->bridge();
        const auto pending = samples.pool().pendingCount();
        const bool scanning = package && context.plugins && ! context.plugins->scanned();
        if (! started_)
        {
            started_ = nowMs;
            lastProgress_ = nowMs;
        }
        // A shrinking USB queue or the package's first scan can extend the wait. Redraws and audio
        // callbacks cannot, and there is an overall deadline even when work keeps arriving.
        if (pending < pending_ || scanning)
            lastProgress_ = nowMs;
        pending_ = pending;

        const bool ready = pending == 0 && samples.workers().idle() && samples.streamer().startsReady() &&
                           (! context.decks || context.decks->projectReady()) &&
                           (! context.plugins || context.plugins->projectReady()) && ! scanning;
        if (! ready)
            afterBlock_.reset();
        else if (! afterBlock_)
            afterBlock_ = bridge.engineBlock();
        else if (bridge.drainedBlock() > *afterBlock_ && bridge.engineBlock() >= *afterBlock_ + 2)
        {
            if (bridge.dropped() == dropped_)
                return State::Ready;
            APP_LOG_WARN("project", "audio setup lost %llu bridge messages",
                         static_cast<unsigned long long>(bridge.dropped() - dropped_));
            return State::Incomplete;
        }

        constexpr double kStallMs = 30000.0, kMaximumMs = 120000.0;
        if (nowMs - lastProgress_ >= kStallMs || nowMs - *started_ >= kMaximumMs)
        {
            APP_LOG_WARN("project", "audio setup timeout after %.0f ms, %zu pending samples, waiting for %s",
                         nowMs - *started_, pending, ready ? "audio blocks" : "samples, decks or plug-ins");
            return State::Incomplete;
        }
        return State::Waiting;
    }

private:
    std::uint64_t dropped_;
    std::optional<double> started_;
    std::optional<std::uint64_t> afterBlock_;
    double lastProgress_ = 0;
    std::size_t pending_ = 0;
};
} // namespace app
