// EXPORT TO PIANO ROLL (PLUGIN menu, SHIFT + push on Slink): Slink's own line as steps of the pattern on screen
// (domain/Slink.h; from mtslp's DriftOS fork). Options, then a summary to confirm: the steps are one undo step. The plan
// is made for the summary and dropped if the project, the track or its plug-in changed before EXPORT.
#include "app/PluginHost.h"
#include "app/views/track/SlinkReader.h"
#include "app/views/track/TrackShared.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "model/Pattern.h"
#include "model/Project.h"

#include <array>
#include <memory>
#include <string>

namespace app::track
{
namespace
{
enum Row : int
{
    kModeRow,
    kRepeatRow,
    kAccentsRow,
    kSlidesRow,
    kSwingRow,
    kNotesRow,
    kReviewRow
};

struct Choice
{
    domain::slink::Options line {};
    bool toNotes = true;
};

struct Export
{
    Shared& sh;
    int scene, pattern, track;
    std::uint64_t project;
    plugin::adapters::PluginInstrument* node;

    // The Slink the options were opened for, still selected and running.
    bool stands() const
    {
        auto* host = sh.ctx.plugins;
        return host != nullptr && sh.scene() == scene && sh.pattern() == pattern && sh.track() == track &&
               sh.bus().generation() == project && host->tracks().live(scene, track) &&
               host->tracks().node(scene, track) == node;
    }

    void review(const Choice& choice) const
    {
        if (! stands())
            return sh.toast("TRACK CHANGED - EXPORT AGAIN");
        if (sh.bus().inGroup())
            return sh.toast("STOP RECORDING FIRST");
        auto& inst = node->instance();
        if (inst.editsPending() || inst.restartPending())
            return sh.toast("SLINK IS BUSY - TRY AGAIN");
        domain::slink::Score score;
        if (! slink::read(inst, score))
            return sh.toast("CANNOT READ SLINK'S STEPS");
        const auto& settings = sh.project().settings;
        const auto& source = sh.project().scenes[static_cast<std::size_t>(scene)];
        const auto& tr = source.tracks[static_cast<std::size_t>(track)];
        const auto& pat = source.patterns[static_cast<std::size_t>(pattern)];
        auto copy = std::make_unique<model::Pattern>(pat);
        const auto report = domain::slink::print(*copy, tr, track, sh.playedSteps(pat.length), settings.swing,
                                                 inst.takesTranspose(), score, choice.line);
        if (! report.error.empty())
            return sh.toast(report.error);

        const auto t = static_cast<std::size_t>(track);
        const bool toNotes = choice.toNotes && ! slink::playsNotes(inst);
        const auto many = [](int n, std::string_view one)
        { return std::to_string(n) + " " + std::string(one) + (n == 1 ? "" : "S"); };
        gui::MessageRequest m;
        m.title = "EXPORT TO PIANO ROLL";
        std::string line = many(report.written, "NOTE") + " TO PATTERN " + std::to_string(pattern + 1);
        if (report.replaced > 0)
            line += ", REPLACING " + many(report.replaced, "TRIGGER");
        if (report.skipped > 0)
            line += ", " + many(report.skipped, "NOTE") + " SKIPPED ON USED STEPS";
        m.lines.push_back(std::move(line));
        if (report.cut)
            m.lines.emplace_back("SLINK'S LINE STARTS AGAIN WITH THIS LOOP");
        if (slink::roundsKeys(inst))
            m.lines.emplace_back("THIS SCALE'S KEYS ROUND TO SEMITONES");
        if (copy->midiFxOff[t] != pat.midiFxOff[t] || copy->printedGenerator[t] != pat.printedGenerator[t])
            m.lines.emplace_back("MIDI FX AND GENERATE GO OFF FOR THIS PATTERN");
        if (! tr.ampEnv.velocitySensitive)
            m.lines.emplace_back("TRACK VELOCITY GOES ON IN EVERY PATTERN");
        if (toNotes)
            m.lines.emplace_back("SLINK GOES TO NOTES MODE IN EVERY PATTERN");
        m.buttons = {{"CANCEL"}, {"EXPORT", gui::ButtonStyle::Primary}};
        m.defaultButton = report.replaced > 0 ? 0 : 1;

        const base::SceneIndex at {scene};
        auto group = std::make_unique<edit::CommandGroup>("EXPORT TO PIANO ROLL");
        if (! tr.ampEnv.velocitySensitive) // else every note would be as loud as an accent
            group->add(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive,
                                                        base::Scope::ofTrack(at, base::TrackIndex {track}), 1,
                                                        edit::Coalesce::No));
        group->add(edit::makeExchange("EXPORT TO PIANO ROLL", edit::patternSlot(at, base::PatternIndex {pattern}),
                                      std::move(copy)));
        const auto revision = sh.bus().sceneRevisions()[static_cast<std::size_t>(scene)].scene;
        auto plan = std::make_shared<std::unique_ptr<edit::Command>>(std::move(group));
        m.onResult = [self = *this, plan, revision, toNotes](int button)
        {
            if (button != 1 || *plan == nullptr)
                return;
            auto& shared = self.sh;
            if (! self.stands() || shared.bus().inGroup() ||
                shared.bus().sceneRevisions()[static_cast<std::size_t>(self.scene)].scene != revision)
                return shared.toast("TRACK CHANGED - EXPORT AGAIN");
            if (! shared.bus().execute(std::move(*plan)))
                return shared.toast("THE EXPORT WAS REFUSED");
            // The steps play Slink only in its own Mode: Notes.
            if (toNotes && ! self.node->instance().setValue(slink::kMode, 1))
                return shared.toast("EXPORTED - SET SLINK TO NOTES");
            shared.toast("EXPORTED TO PIANO ROLL");
        };
        sh.ctx.host->showMessage(std::move(m));
    }
};
} // namespace

void exportSlink(Shared& sh)
{
    if (sh.ctx.host == nullptr || sh.ctx.plugins == nullptr)
        return;
    const Export job {sh, sh.scene(), sh.pattern(), sh.track(), sh.bus().generation(),
                      sh.ctx.plugins->tracks().node(sh.scene(), sh.track())};
    if (job.node == nullptr || ! job.stands() || job.node->instance().info().id != slink::kId)
        return sh.toast("SELECT A TRACK WITH SLINK");
    gui::SettingRequest req;
    req.title = "EXPORT TO PIANO ROLL";
    req.rows.resize(kReviewRow + 1);
    req.rows[kModeRow] = {"STEPS", {"REPLACE", "KEEP USED"}};
    req.rows[kRepeatRow] = {"REPEAT", {"FILL PATTERN", "ONCE"}};
    req.rows[kAccentsRow] = {"ACCENTS", {"ON", "OFF"}};
    req.rows[kSlidesRow] = {"SLIDES", {"ON", "OFF"}};
    req.rows[kSwingRow] = {"SLINK SWING", {"ON", "OFF"}};
    req.rows[kNotesRow] = {"SWITCH TO NOTES", {"ON", "OFF"}};
    req.rows[kReviewRow].label = "REVIEW";
    req.rows[kReviewRow].action = req.rows[kReviewRow].closeOnAction = true;
    req.onCommit = [job, choice = Choice {}](int row, int option, float) mutable
    {
        const bool first = option == 0;
        switch (row)
        {
        case kModeRow: choice.line.merge = ! first; break;
        case kRepeatRow: choice.line.once = ! first; break;
        case kAccentsRow: choice.line.accents = first; break;
        case kSlidesRow: choice.line.slides = first; break;
        case kSwingRow: choice.line.swing = first; break;
        case kNotesRow: choice.toNotes = first; break;
        case kReviewRow: job.review(choice); break;
        default: break;
        }
    };
    sh.ctx.host->showSetting(std::move(req));
}
} // namespace app::track
