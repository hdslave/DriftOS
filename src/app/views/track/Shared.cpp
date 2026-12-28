#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "model/BarMode.h"
#include "model/Project.h"

namespace app::track
{
const model::Project& Shared::project() const noexcept
{
    return ctx.bus->project();
}

bool Shared::screenBlank() const noexcept
{
    return ctx.power != nullptr && ctx.power->dimmed();
}

const dsp::SampleBuffer* Shared::buffer(int track) const noexcept
{
    if (ctx.samples == nullptr)
        return nullptr;
    return ctx.samples->tracks().current(base::SceneIndex(scene()), base::TrackIndex(track & (base::kTracks - 1)));
}

int Shared::scene() const noexcept
{
    if (const auto* st = ctx.state())
        return (st->scene - 1) & (base::kScenes - 1);
    return project().settings.currentScene & (base::kScenes - 1);
}

int Shared::pattern() const noexcept
{
    if (const auto* st = ctx.state())
        return (st->pattern - 1) & (base::kPatterns - 1);
    return project().settings.currentPattern & (base::kPatterns - 1);
}

int Shared::track() const noexcept
{
    if (const auto* st = ctx.state())
        return (st->selectedTrack - 1) & (base::kTracks - 1);
    return 0;
}

int Shared::patternStep(int length, float* fraction) const noexcept
{
    if (fraction != nullptr)
        *fraction = 0;
    if (ctx.engine == nullptr || length <= 0)
        return 0;
    const auto feed = ctx.engine->feed();
    if (! feed.playing || feed.scene != scene() || feed.pattern != pattern())
        return 0;
    return heardPatternStep(feed, length, fraction) + 1;
}

int Shared::playStep(int length) const noexcept
{
    if (ctx.engine == nullptr || length <= 0)
        return 0;
    const auto feed = ctx.engine->feed();
    if (! feed.playing || feed.scene != scene() || feed.pattern != pattern())
        return 0;
    const auto& sc = project().scenes[static_cast<std::size_t>(scene())];
    return heardTrackStep(feed, length, sc.patterns[static_cast<std::size_t>(pattern())].loops, track()) + 1;
}

int Shared::maxSteps() const noexcept
{
    return maxPatternSteps(ctx.settings);
}

int Shared::playedSteps(int length) const noexcept
{
    return model::playedSteps(length, maxSteps());
}

void Shared::endPick()
{
    if (! pick)
        return;
    const auto closed = std::move(pick->closed);
    pick.reset(); // first: what it calls may ask for another
    if (closed)
        closed();
}

void Shared::toast(std::string_view text) const
{
    if (ctx.host != nullptr)
        ctx.host->showToast(text);
}

bool TouchNote::press(engine::notes::LiveNote note)
{
    const auto* state = sh_.ctx.state();
    if (held_.velocity != 0 || state == nullptr || sh_.ctx.engine == nullptr)
        return false;
    note.track = static_cast<std::uint8_t>(sh_.track());
    note.port = engine::notes::LiveNote::kAuditionPort;
    note.auditionScene = static_cast<std::int8_t>(sh_.scene());
    if (! sh_.ctx.engine->bridge().postNote(note))
        return false;
    held_ = note;
    popupSerial_ = state->popupSerial;
    screen_ = sh_.ctx.host != nullptr ? sh_.ctx.host->current().id : std::string_view {};
    return true;
}

void TouchNote::release()
{
    if (held_.velocity == 0)
        return;
    auto off = held_;
    off.velocity = 0;
    releasePending_ = ! sh_.ctx.engine->bridge().postNote(off);
    if (! releasePending_)
        held_ = {};
}

void TouchNote::update()
{
    if (held_.velocity == 0)
        return;
    const auto* state = sh_.ctx.state();
    if (releasePending_ || state == nullptr || state->popupSerial != popupSerial_ ||
        sh_.scene() != held_.auditionScene || sh_.track() != held_.track ||
        (sh_.ctx.host != nullptr && sh_.ctx.host->current().id != screen_))
        release();
}
} // namespace app::track
