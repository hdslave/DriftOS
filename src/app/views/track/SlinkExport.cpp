#include "app/views/track/SlinkReader.h"
#include "app/views/track/TrackShared.h"
#include "app/PluginHost.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"

#include <array>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
struct Target
{
    Shared& sh;
    int scene, pattern, track;
    std::uint64_t generation;
    plugin::adapters::PluginInstrument* node;

    bool valid() const
    {
        auto* host = sh.ctx.plugins;
        return host && sh.scene() == scene && sh.pattern() == pattern && sh.track() == track &&
               generation == sh.bus().generation() && host->tracks().live(scene, track) &&
               host->tracks().node(scene, track) == node && ! sh.bus().inGroup();
    }

    void preview(domain::slink::Options opt) const
    {
        if (! valid())
            return sh.toast("CHECK TRACK AND STOP RECORDING");
        auto& inst = node->instance();
        domain::slink::Score score;
        if (inst.editsPending() || inst.restartPending())
            return sh.toast("SLINK BUSY - TRY AGAIN");
        if (! slink::read(inst.plugin(), score) || ! inst.param(slink::mode))
            return sh.toast("CANNOT READ SLINK STEPS");
        const auto& project = sh.project();
        const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
        const auto& tr = sc.tracks[static_cast<std::size_t>(track)];
        const auto& source = sc.patterns[static_cast<std::size_t>(pattern)];
        auto copy = std::make_unique<model::Pattern>(source);
        const auto report = domain::slink::print(*copy, tr, track, sh.playedSteps(source.length),
                                                 project.settings.swing, score, opt);
        if (! report.error.empty())
            return sh.toast(report.error);

        gui::MessageRequest m;
        m.title = "SLINK TO PIANO ROLL";
        char buf[128];
        const auto clock = inst.valueText(18, score.division);
        std::snprintf(buf, sizeof buf, "%d steps at %s   /   Pattern %02d   Track %02d", score.count, clock.c_str(),
                      pattern + 1, track + 1);
        m.lines.emplace_back(buf);
        std::snprintf(buf, sizeof buf, "%d notes   /   %d %s", report.written,
                      opt.merge ? report.skipped : report.replaced, opt.merge ? "occupied steps skipped" : "triggers replaced");
        m.lines.emplace_back(buf);
        if (report.truncated || report.rounded)
            m.lines.emplace_back(report.truncated ? (report.rounded ? "Loop cuts phrase. Timing rounded." : "Loop cuts phrase.")
                                                  : "Timing or short gates rounded to grid limits.");
        if (! score.precise)
            m.lines.emplace_back(report.appletSlide ? "MIDI pitch rounding and 303 glide apply."
                                                    : "Microtones round to MIDI semitones.");
        const auto t = static_cast<std::size_t>(track);
        if (copy->midiFxOff[t] != source.midiFxOff[t] || copy->printedGenerator[t] != source.printedGenerator[t])
            m.lines.emplace_back("Bypass MIDI FX and Generate on this pattern.");
        if (score.precise)
            m.lines.emplace_back("Slink Roll: fine pitch and slide data included.");
        if (! tr.ampEnv.velocitySensitive)
            m.lines.emplace_back("Enable velocity for this track in all patterns.");
        m.buttons = {{"CANCEL"}, {"EXPORT", gui::ButtonStyle::Primary}};
        m.defaultButton = report.replaced || report.truncated ? 0 : 1;

        auto group = std::make_unique<edit::CommandGroup>("SLINK EXPORT");
        const base::SceneIndex si {scene};
        if (! tr.ampEnv.velocitySensitive)
            group->add(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive,
                base::Scope::ofTrack(si, base::TrackIndex {track}), 1, edit::Coalesce::No));
        group->add(edit::makeExchange("SLINK EXPORT", edit::patternSlot(si, base::PatternIndex {pattern}), std::move(copy)));
        const auto revision = sh.bus().sceneRevisions()[static_cast<std::size_t>(scene)].scene;
        auto pending = std::make_shared<std::unique_ptr<edit::Command>>(std::move(group));
        m.onResult = [target = *this, revision, pending, opt](int button)
        {
            if (button != 1 || ! *pending)
                return;
            auto& owner = target.sh;
            if (! target.valid() || owner.bus().sceneRevisions()[static_cast<std::size_t>(target.scene)].scene != revision)
                return owner.toast("TARGET CHANGED - EXPORT AGAIN");
            auto& live = target.node->instance();
            if (opt.notes && (! live.hasEditRoom(3) || live.restartPending()))
                return owner.toast("SLINK BUSY - TRY AGAIN");
            if (! owner.bus().execute(std::move(*pending)))
                return owner.toast("EXPORT REFUSED");
            if (opt.notes && ! live.setValue(slink::mode, 1))
                return owner.toast("EXPORTED - SELECT NOTES MODE");
            owner.toast("EXPORTED TO PIANO ROLL");
        };
        sh.ctx.host->showMessage(std::move(m));
    }
};
}

void exportSlink(Shared& sh)
{
    if (! sh.ctx.host || ! sh.ctx.plugins)
        return;
    Target target {sh, sh.scene(), sh.pattern(), sh.track(), sh.bus().generation(),
                   sh.ctx.plugins->tracks().node(sh.scene(), sh.track())};
    if (! target.node || ! target.valid() || target.node->instance().info().id != slink::id)
        return sh.toast("SELECT SLINK AND STOP RECORDING");
    gui::SettingRequest req;
    req.title = "SLINK TO PIANO ROLL";
    req.rows = {{"MODE", {"REPLACE", "MERGE"}}, {"REPEAT", {"FILL PATTERN", "ONCE"}},
                {"ACCENTS", {"ON", "OFF"}}, {"SLIDES", {"ON", "OFF"}}, {"SWING", {"ON", "OFF"}},
                {"SWITCH TO NOTES", {"ON", "OFF"}}, {"REVIEW EXPORT", {}, 0, nullptr, 0, false, true, true}};
    req.onCommit = [target, flags = std::array<int, 6> {}](int row, int value, float) mutable
    {
        if (row == 6)
            target.preview({flags[0] != 0, flags[1] != 0, ! flags[2], ! flags[3], ! flags[4], ! flags[5]});
        else
            flags[static_cast<std::size_t>(row)] = value;
    };
    sh.ctx.host->showSetting(std::move(req));
}
}
