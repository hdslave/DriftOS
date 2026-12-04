// The send hint (domain/SendHint.h): every kPollMs a frame hook asks the monitor whether a track's SEND AMOUNT
// modulation just became one that cannot be heard (in the selected scene; the touch strip acting where STRIP ACTS ON
// says). If so, a toast names the track and the reason for kHoldMs, and the log records it. Once per change; the
// monitor starts again from nothing when the bus holds another project (open, new, import), so a project that opens
// in that state is told once. Message thread.
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"

#include "base/Log.h"
#include "domain/SendHint.h"
#include "edit/CommandBus.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "model/RibbonLaw.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace app::track
{
namespace
{
constexpr double kPollMs = 200.0;  // a few model reads per track, five times a second
constexpr double kHoldMs = 3000.0; // the toast's time on screen before it fades

struct SendHintPart
{
    explicit SendHintPart(Shared& s) : sh(s) {}
    Shared& sh;
    domain::sendhint::Monitor monitor;
    double nextMs = 0.0;
    std::uint64_t generation = 0; // the bus's project the monitor has seen

    void frame(double nowMs)
    {
        if (sh.ctx.bus == nullptr || nowMs < nextMs)
            return;
        nextMs = nowMs + kPollMs;
        if (sh.bus().generation() != generation)
        {
            generation = sh.bus().generation();
            monitor.reset(); // the state the project opens with is a change: told once
        }
        const int applyTo = sh.ctx.settings != nullptr
                                ? static_cast<int>(std::lround(sh.ctx.settings->get("ribbon.applyTo", 0)))
                                : model::ribbon::kDefaultApplyTo;
        const auto hint = monitor.poll(sh.project(), sh.scene(), sh.track(), applyTo);
        if (hint.track < 0)
            return;
        auto text = domain::sendhint::message(hint);
        std::string tracks;
        for (int t = 0; t < base::kTracks; ++t)
            if (((hint.tracks >> t) & 1u) != 0)
                tracks += (tracks.empty() ? "" : ",") + std::to_string(t + 1);
        APP_LOG_INFO("send", "track %s: SEND AMOUNT is modulated but the send is not heard (%.*s)", tracks.c_str(),
                     static_cast<int>(hint.reason.size()), hint.reason.data());
        if (sh.ctx.host == nullptr)
            return;
        gui::ToastRequest r;
        r.text = std::move(text);
        r.hasGlyph = true;
        r.glyph = gui::glyph::Kind::Caution;
        r.holdMs = kHoldMs;
        sh.ctx.host->showToast(std::move(r));
    }
};
} // namespace

void registerSendHint(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SendHintPart>(sh);
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
}
} // namespace app::track
